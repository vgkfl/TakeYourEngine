add_library(tye_verification_start_method SHARED
    VerificationStartMethod.cpp)

target_include_directories(tye_verification_start_method PRIVATE
    "${PROJECT_SOURCE_DIR}/engine/source")
target_link_libraries(tye_verification_start_method PRIVATE
    tye_kernel_core_only_contracts)
target_compile_features(tye_verification_start_method PRIVATE cxx_std_20)
target_compile_definitions(tye_verification_start_method PRIVATE
    TYE_START_METHOD_BUILD_ID="verification-validation")
set_target_properties(tye_verification_start_method PROPERTIES
    PREFIX ""
    OUTPUT_NAME "tye_verification_start_method"
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${TYE_START_METHOD_OUTPUT_DIRECTORY}"
    RUNTIME_OUTPUT_DIRECTORY "${TYE_START_METHOD_OUTPUT_DIRECTORY}")

foreach(config Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER "${config}" config_upper)
    set_target_properties(tye_verification_start_method PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY_${config_upper}
            "${TYE_START_METHOD_OUTPUT_DIRECTORY}"
        RUNTIME_OUTPUT_DIRECTORY_${config_upper}
            "${TYE_START_METHOD_OUTPUT_DIRECTORY}")
endforeach()

if(APPLE)
    target_link_options(tye_verification_start_method PRIVATE
        "-Wl,-exported_symbol,_TYE_GetStartMethodInterface_v4")
endif()

if(MSVC)
    target_compile_options(tye_verification_start_method PRIVATE
        /W4 /permissive- /utf-8)
else()
    target_compile_options(tye_verification_start_method PRIVATE
        -Wall -Wextra -Wpedantic)
endif()
