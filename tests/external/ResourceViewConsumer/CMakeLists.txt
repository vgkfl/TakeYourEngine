cmake_minimum_required(VERSION 3.20)
project(TyeInstalledResourceViewConsumer LANGUAGES C)

foreach(required SDK_PREFIX FIXTURE_SOURCE OUTPUT_DIRECTORY)
    if(NOT DEFINED ${required} OR NOT IS_ABSOLUTE "${${required}}")
        message(FATAL_ERROR "${required} must be an absolute local path")
    endif()
endforeach()
foreach(header module/RuntimeModuleCApi.h resource/ResourceLoadCApi.h resource/ResourceViewCApi.h)
    if(header MATCHES "^module/")
        set(owner ModuleManager)
    else()
        set(owner ResourceManager)
    endif()
    if(NOT EXISTS "${SDK_PREFIX}/include/${owner}/include/Interface/tye/${header}")
        message(FATAL_ERROR "Current installed SDK header is missing: ${header}")
    endif()
endforeach()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
add_library(tye_installed_resource_view_consumer SHARED "${FIXTURE_SOURCE}")
target_include_directories(tye_installed_resource_view_consumer PRIVATE
    "${SDK_PREFIX}/include")
target_compile_definitions(tye_installed_resource_view_consumer PRIVATE
    TYE_RESOURCE_LOAD_FIXTURE=1 TYE_RESOURCE_VIEW_CONSUMER_FIXTURE=1)
set_target_properties(tye_installed_resource_view_consumer PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO C_VISIBILITY_PRESET hidden
    LIBRARY_OUTPUT_DIRECTORY "${OUTPUT_DIRECTORY}"
    RUNTIME_OUTPUT_DIRECTORY "${OUTPUT_DIRECTORY}")
if(NOT MSVC)
    target_compile_options(tye_installed_resource_view_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
# No package lookup, downloads, core library, or C++ SDK link dependency.
