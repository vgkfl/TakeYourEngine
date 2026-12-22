cmake_minimum_required(VERSION 3.20)
project(TyeInstalledLocationSource LANGUAGES CXX)
find_package(TyeModuleSdk 13.0.0 EXACT CONFIG REQUIRED)
add_library(location_sdk_source_fixture SHARED ../../fixtures/LocationSdkSourceFixture.cpp)
target_link_libraries(location_sdk_source_fixture PRIVATE TYE::ModuleSdk)
set_target_properties(location_sdk_source_fixture PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
