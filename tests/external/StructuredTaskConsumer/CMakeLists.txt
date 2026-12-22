cmake_minimum_required(VERSION 3.20)
project(TyeInstalledStructuredTask LANGUAGES CXX)
if(NOT IS_ABSOLUTE "${SDK_PREFIX}" OR NOT IS_ABSOLUTE "${OUTPUT_DIRECTORY}")
    message(FATAL_ERROR "Absolute local SDK_PREFIX and OUTPUT_DIRECTORY required")
endif()
find_package(TyeModuleSdk 13.0.0 EXACT CONFIG REQUIRED
    PATHS "${SDK_PREFIX}/lib/cmake/TyeModuleSdk" NO_DEFAULT_PATH)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
add_library(tye_installed_structured_task SHARED Consumer.cpp)
target_link_libraries(tye_installed_structured_task PRIVATE TYE::ModuleSdk)
set_target_properties(tye_installed_structured_task PROPERTIES
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
    LIBRARY_OUTPUT_DIRECTORY "${OUTPUT_DIRECTORY}")
if(NOT MSVC)
    target_compile_options(tye_installed_structured_task PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
if(APPLE)
    target_link_options(tye_installed_structured_task PRIVATE "-Wl,-exported_symbol,_TYE_LoadModuleBootstrap_v1")
endif()
