# Pinned, private implementation dependencies. No configure/build downloads.
include_guard(GLOBAL)
get_filename_component(_tye_rml_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${_tye_rml_root}/tools/build/prepare_rmlui.py" --verify
    RESULT_VARIABLE _tye_rml_verified OUTPUT_VARIABLE _tye_rml_output ERROR_VARIABLE _tye_rml_error)
if(NOT _tye_rml_verified EQUAL 0)
    message(FATAL_ERROR "Offline RmlUi inputs unavailable: ${_tye_rml_error}\nRun tools/build/prepare_rmlui.py --download explicitly.")
endif()
set(TYE_RMLUI_SOURCE_DIR "${_tye_rml_root}/.cache/third-party/rmlui/6.3/RmlUi-6.3")
set(TYE_FREETYPE_SOURCE_DIR "${_tye_rml_root}/.cache/third-party/freetype/2.13.3/freetype-VER-2-13-3")
set(TYE_UI_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/ui")
execute_process(COMMAND "${Python3_EXECUTABLE}" "${_tye_rml_root}/tools/codegen/embed_ui_font.py"
    "${TYE_RMLUI_SOURCE_DIR}/Samples/assets/LatoLatin-Regular.ttf" "${TYE_UI_GENERATED_DIR}/DefaultUiFont.hpp"
    COMMAND_ERROR_IS_FATAL ANY)
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
if(DEFINED BUILD_SHARED_LIBS)
    set(_tye_rml_had_shared TRUE)
    set(_tye_rml_saved_shared "${BUILD_SHARED_LIBS}")
endif()
set(BUILD_SHARED_LIBS OFF)
add_subdirectory("${TYE_FREETYPE_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/third-party/freetype" EXCLUDE_FROM_ALL)
add_library(Freetype::Freetype ALIAS freetype)
set(FREETYPE_LIBRARY freetype CACHE STRING "" FORCE)
set(FREETYPE_INCLUDE_DIR_ft2build "${TYE_FREETYPE_SOURCE_DIR}/include" CACHE PATH "" FORCE)
set(FREETYPE_INCLUDE_DIR_freetype2 "${TYE_FREETYPE_SOURCE_DIR}/include" CACHE PATH "" FORCE)
set(FREETYPE_INCLUDE_DIRS "${TYE_FREETYPE_SOURCE_DIR}/include;${CMAKE_CURRENT_BINARY_DIR}/third-party/freetype/include" CACHE STRING "" FORCE)
set(RMLUI_SAMPLES OFF CACHE BOOL "" FORCE)
set(RMLUI_LUA_BINDINGS OFF CACHE BOOL "" FORCE)
foreach(_tye_rml_option IN ITEMS RMLUI_SVG_PLUGIN RMLUI_LOTTIE_PLUGIN RMLUI_HARFBUZZ_SAMPLE
        RMLUI_IME_SAMPLE_USE_NOTO_FONTS RMLUI_TRACY_PROFILING RMLUI_CUSTOM_CONFIGURATION)
    set(${_tye_rml_option} OFF CACHE BOOL "" FORCE)
endforeach()
set(RMLUI_FONT_ENGINE freetype CACHE STRING "" FORCE)
set(RMLUI_BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory("${TYE_RMLUI_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/third-party/rmlui" EXCLUDE_FROM_ALL)

# RmlUi 6.3 pre-rasterizes 95 ASCII glyphs for *every* primary face size.
# Use its existing on-demand path (as for fallback faces) for HUD fonts too.
# Adapt only the build copy, keeping the verified upstream archive intact.
set(_tye_font_dir "${TYE_RMLUI_SOURCE_DIR}/Source/Core/FontEngineDefault")
set(_tye_family "${_tye_font_dir}/FontFamily.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_tye_family}")
file(READ "${_tye_family}" _tye_original)
string(REPLACE "matching_face->GetHandle(size, true)" "matching_face->GetHandle(size, false)"
    _tye_lazy "${_tye_original}")
get_target_property(_tye_rml_sources rmlui_core SOURCES)
if(_tye_lazy STREQUAL _tye_original OR NOT _tye_family IN_LIST _tye_rml_sources)
    message(FATAL_ERROR "Review the RmlUi font cache integration for this new source version.")
endif()
set(_tye_lazy_source "${TYE_UI_GENERATED_DIR}/FontFamily.cpp")
file(CONFIGURE OUTPUT "${_tye_lazy_source}" CONTENT "${_tye_lazy}" @ONLY)
list(REMOVE_ITEM _tye_rml_sources "${_tye_family}")
set_property(TARGET rmlui_core PROPERTY SOURCES "${_tye_rml_sources}" "${_tye_lazy_source}")
set_source_files_properties("${_tye_lazy_source}" TARGET_DIRECTORY rmlui_core
    PROPERTIES INCLUDE_DIRECTORIES "${_tye_font_dir}")

# Keep the rasterizer and atlas packing fast in debug builds of the editor.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(freetype PRIVATE "$<$<CONFIG:Debug>:-O2>")
    set_source_files_properties("${_tye_font_dir}/FontFaceLayer.cpp" "${_tye_font_dir}/FontFaceHandleDefault.cpp"
        "${_tye_font_dir}/FreeTypeInterface.cpp" TARGET_DIRECTORY rmlui_core
        PROPERTIES SKIP_PRECOMPILE_HEADERS ON COMPILE_OPTIONS "$<$<CONFIG:Debug>:-O2>")
endif()
foreach(_tye_rml_target IN ITEMS freetype rmlui_core rmlui_debugger)
    if(TARGET ${_tye_rml_target})
        set_target_properties(${_tye_rml_target} PROPERTIES POSITION_INDEPENDENT_CODE ON
            CXX_VISIBILITY_PRESET hidden C_VISIBILITY_PRESET hidden
            VISIBILITY_INLINES_HIDDEN YES TYE_PLATFORM_LIBRARY TRUE)
    endif()
endforeach()
if(_tye_rml_had_shared)
    set(BUILD_SHARED_LIBS "${_tye_rml_saved_shared}")
else()
    unset(BUILD_SHARED_LIBS)
endif()
