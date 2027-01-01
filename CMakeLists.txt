cmake_minimum_required(VERSION 3.24)
project(epsydo LANGUAGES CXX)

include(FetchContent)
include(CheckIncludeFileCXX)
if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD)
endif()

set(EPSYDO_FILAMENT_VERSION "1.81.1" CACHE STRING "Official Google Filament release version to download if FILAMENT_ROOT is not set")
set(FILAMENT_ROOT "$ENV{FILAMENT_ROOT}" CACHE PATH "Optional path to an existing Filament SDK directory")

if(NOT FILAMENT_ROOT)
    if(WIN32)
        set(EPSYDO_FILAMENT_PLATFORM "windows")
    elseif(APPLE)
        set(EPSYDO_FILAMENT_PLATFORM "mac")
    else()
        set(EPSYDO_FILAMENT_PLATFORM "linux")
    endif()
    set(FILAMENT_URL "https://github.com/google/filament/releases/download/v${EPSYDO_FILAMENT_VERSION}/filament-v${EPSYDO_FILAMENT_VERSION}-${EPSYDO_FILAMENT_PLATFORM}.tgz")
    message(STATUS "FILAMENT_ROOT not set; fetching official Filament v${EPSYDO_FILAMENT_VERSION} (${EPSYDO_FILAMENT_PLATFORM}) SDK...")
    FetchContent_Declare(
        filament_sdk
        URL "${FILAMENT_URL}"
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(filament_sdk)
    set(FILAMENT_ROOT "${filament_sdk_SOURCE_DIR}")
endif()

find_package(glfw3 CONFIG REQUIRED)
find_package(WebP CONFIG REQUIRED)
find_package(Freetype REQUIRED)
find_package(harfbuzz CONFIG REQUIRED)
find_package(ICU REQUIRED COMPONENTS uc data)
find_package(Microsoft.GSL CONFIG REQUIRED)
find_package(FFMPEG REQUIRED COMPONENTS avcodec avformat avutil swscale swresample)
find_package(libzip CONFIG REQUIRED)
find_package(LibArchive REQUIRED)
find_path(STB_INCLUDE stb_image.h REQUIRED)
find_path(BOOST_INCLUDE boost/container_hash/hash.hpp REQUIRED)
find_program(MATC matc HINTS "${FILAMENT_ROOT}/bin" REQUIRED)

# Fetch Cobbletext (cross-platform FreeType + HarfBuzz + ICU text shaping & atlas engine)
FetchContent_Declare(
    cobbletext_src
    GIT_REPOSITORY https://github.com/chfoo/cobbletext.git
    GIT_TAG master
    GIT_SHALLOW TRUE
)
FetchContent_Populate(cobbletext_src)

# Patch Cobbletext's LineBreaker for ICU 79+: ICU 79 classifies end-of-text as UBRK_LINE_HARD,
# which otherwise causes LineBreaker to skip the last character of every string.
set(_ct_lb "${cobbletext_src_SOURCE_DIR}/src/internal/layout/LineBreaker.cpp")
file(READ "${_ct_lb}" _ct_lb_src)
if(NOT _ct_lb_src MATCHES "EPSYDO_ICU79_EOF_FIX")
    string(REPLACE
        "    auto isBoundary = lineBreaker->isBoundary(codeUnitIndex);"
        "    // EPSYDO_ICU79_EOF_FIX: never treat end-of-text as a hard line break unless the char is a real newline.\n    if (codeUnitIndex >= text->length()) {\n        const UChar32 ch = text->char32At(stringIndexer.codePointToCodeUnit(codePointIndex));\n        return ch == 0x0A || ch == 0x0D || ch == 0x85 || ch == 0x2028 || ch == 0x2029;\n    }\n    auto isBoundary = lineBreaker->isBoundary(codeUnitIndex);"
        _ct_lb_src "${_ct_lb_src}"
    )
    file(WRITE "${_ct_lb}" "${_ct_lb_src}")
endif()

set(COBBLETEXT_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/cobbletext_gen")
file(MAKE_DIRECTORY "${COBBLETEXT_GEN_DIR}")

file(WRITE "${COBBLETEXT_GEN_DIR}/Version.h"
"#pragma once
#define COBBLETEXT_VERSION_MAJOR 0
#define COBBLETEXT_VERSION_MINOR 2
#define COBBLETEXT_VERSION_PATCH 1
")

set(COBBLETEXT_RESOURCE_CPP "${COBBLETEXT_GEN_DIR}/Resource.cpp")
if(NOT EXISTS "${COBBLETEXT_RESOURCE_CPP}")
    file(READ "${cobbletext_src_SOURCE_DIR}/lib/adobe-notdef/AND-Regular.otf" _notdef_hex HEX)
    string(LENGTH "${_notdef_hex}" _notdef_hex_len)
    math(EXPR _notdef_size "${_notdef_hex_len} / 2")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _notdef_bytes "${_notdef_hex}")
    file(WRITE "${COBBLETEXT_RESOURCE_CPP}"
"#include \"Resource.hpp\"
namespace cobbletext {
const uint8_t Resource::ADOBE_NOTDEF[] = {
${_notdef_bytes}
};
const size_t Resource::ADOBE_NOTDEF_SIZE = ${_notdef_size};
}
")
endif()

file(GLOB COBBLETEXT_SOURCES
    "${cobbletext_src_SOURCE_DIR}/src/*.cpp"
    "${cobbletext_src_SOURCE_DIR}/src/c/*.cpp"
    "${cobbletext_src_SOURCE_DIR}/src/internal/*.cpp"
    "${cobbletext_src_SOURCE_DIR}/src/internal/*/*.cpp"
)

add_library(cobbletext STATIC ${COBBLETEXT_SOURCES} "${COBBLETEXT_RESOURCE_CPP}")
target_compile_features(cobbletext PUBLIC cxx_std_17)
CHECK_INCLUDE_FILE_CXX("uchar.h" COBBLETEXT_HAS_UCHAR_H)
target_compile_definitions(cobbletext PUBLIC COBBLETEXT_STATIC=1)
target_compile_definitions(cobbletext PRIVATE STB_IMAGE_RESIZE_STATIC)
if(NOT COBBLETEXT_HAS_UCHAR_H)
    target_compile_definitions(cobbletext PUBLIC COBBLETEXT_NO_UCHAR_H=1)
endif()
if(WIN32)
    set_target_properties(cobbletext PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreaded)
    target_compile_definitions(cobbletext PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
    if(MSVC)
        target_compile_options(cobbletext PRIVATE /MP)
    endif()
endif()
target_include_directories(cobbletext PUBLIC "${cobbletext_src_SOURCE_DIR}/include")
target_include_directories(cobbletext PRIVATE
    "${cobbletext_src_SOURCE_DIR}/include/cobbletext"
    "${cobbletext_src_SOURCE_DIR}/src"
    "${COBBLETEXT_GEN_DIR}"
    "${STB_INCLUDE}"
    "${BOOST_INCLUDE}"
    ${FREETYPE_INCLUDE_DIRS}
    ${ICU_INCLUDE_DIRS}
)
target_link_libraries(cobbletext PRIVATE
    Freetype::Freetype
    harfbuzz::harfbuzz
    ICU::uc
    ICU::data
    Microsoft.GSL::GSL
)

set(MATERIAL_INCLUDES "")
foreach(name image thumb_grid ui)
    set(material_out "${CMAKE_CURRENT_BINARY_DIR}/${name}_material.inc")
    add_custom_command(
        OUTPUT "${material_out}"
        COMMAND "${MATC}" --platform desktop --api vulkan --output-format header --output "${material_out}"
                "${CMAKE_CURRENT_SOURCE_DIR}/materials/${name}.mat"
        DEPENDS "materials/${name}.mat"
        VERBATIM
    )
    list(APPEND MATERIAL_INCLUDES "${material_out}")
endforeach()

if(WIN32)
    set(EPSYDO_PLATFORM_SOURCES
        src/platform/win32_system.cpp
        src/platform/win32_crash.cpp
        src/platform/win32_pdf.cpp
        src/platform/win32_shell_thumbs.cpp
        src/platform/win32_shell_nav.cpp
        src/platform/win32_file_ops.cpp
        src/platform/win32_folder_watcher.cpp
        src/platform/win32_audio.cpp
        src/platform/win32_http.cpp
        src/platform/win32_install.cpp
        src/platform/win32_window_host.cpp
        assets/epsydo.rc
    )
    set_source_files_properties(assets/epsydo.rc PROPERTIES
        OBJECT_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/epsydo.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/filetypes/png.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/filetypes/jpg.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/filetypes/webp.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/filetypes/gif.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/filetypes/bmp.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/filetypes/psd.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/filetypes/tga.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/filetypes/hdr.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/filetypes/pic.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/filetypes/pnm.ico"
    )
else()
    message(FATAL_ERROR "No platform backend implemented for this OS yet (add src/platform/<os>_*.cpp implementing src/platform/platform.hpp).")
endif()

add_executable(epsydo
    src/main.cpp
    src/explorer/explorer_app.cpp
    src/explorer/explorer_context_menu.cpp
    src/explorer/explorer_input.cpp
    src/explorer/shell_nav_store.cpp
    src/explorer/text_viewer_window.cpp
    src/gfx/filament_image_quad.cpp
    src/gfx/filament_runtime.cpp
    src/gfx/filament_thumb_array.cpp
    src/gfx/filament_window_surface.cpp
    src/ui/theme.cpp
    src/explorer/explorer_window.cpp
    src/media/animation_player.cpp
    src/media/audio_waveform.cpp
    src/explorer/batch_ops_controller.cpp
    src/explorer/command_router.cpp
    src/core/compressed_file.cpp
    src/ui/container_layouts.cpp
    src/ui/context_menu_overlay.cpp
    src/ui/dropdown_overlay.cpp
    src/core/delete_plan.cpp
    src/core/favorites.cpp
    src/explorer/favorites_controller.cpp
    src/explorer/file_ops_controller.cpp
    src/core/file_utils.cpp
    src/explorer/filter_controller.cpp
    src/core/folder_index.cpp
    src/explorer/hover_preview_player.cpp
    src/ui/hud_overlay.cpp
    src/media/image_io.cpp
    src/media/image_prefetcher.cpp
    src/explorer/image_view_controller.cpp
    src/core/item_selection.cpp
    src/core/libarchive_file.cpp
    src/core/logging.cpp
    src/media/media_art.cpp
    src/media/media_art_compositor.cpp
    src/media/media_art/itunes_media_art_provider.cpp
    src/media/media_art/media_art_provider.cpp
    src/media/media_art/tmdb_media_art_provider.cpp
    src/media/media_art/tvmaze_media_art_provider.cpp
    src/media/media_art/wikipedia_media_art_provider.cpp
    src/media/media_decode.cpp
    src/media/metadata.cpp
    src/explorer/modal_controller.cpp
    src/ui/modal_dialog.cpp
    src/ui/modal_overlay.cpp
    src/explorer/navigation_controller.cpp
    src/core/settings.cpp
    src/media/similar_images.cpp
    src/media/slideshow_controller.cpp
    src/media/text_rasterizer.cpp
    src/media/thumb_cache.cpp
    src/media/thumb_generator.cpp
    src/explorer/thumb_grid_controller.cpp
    src/explorer/tile_overlays.cpp
    src/ui/toast_overlay.cpp
    src/ui/ui_address_bar.cpp
    src/ui/ui_breadcrumb_bar.cpp
    src/ui/ui_button.cpp
    src/ui/ui_control.cpp
    src/ui/ui_dropdown_menu.cpp
    src/ui/ui_font.cpp
    src/ui/ui_icons.cpp
    src/ui/ui_input_router.cpp
    src/ui/ui_menu.cpp
    src/ui/ui_overlay_stack.cpp
    src/ui/ui_scrollbar.cpp
    src/ui/ui_search_box.cpp
    src/ui/ui_split_pane.cpp
    src/ui/ui_status_bar.cpp
    src/ui/ui_tab_bar.cpp
    src/ui/ui_text_area.cpp
    src/ui/ui_text_input.cpp
    src/ui/ui_title_bar.cpp
    src/ui/ui_toolbar.cpp
    src/ui/ui_tree_view.cpp
    src/ui/ui_window.cpp
    src/ui/ui_window_frame.cpp
    src/explorer/view_mode/empty_folder_view_mode.cpp
    src/explorer/view_mode/explorer_view_mode.cpp
    src/explorer/view_mode/image_view_mode.cpp
    src/explorer/window_renderer.cpp
    src/core/zip_file.cpp
    ${EPSYDO_PLATFORM_SOURCES}
    ${MATERIAL_INCLUDES}
)
target_compile_features(epsydo PRIVATE cxx_std_20)
target_include_directories(epsydo PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(epsydo SYSTEM PRIVATE "${FILAMENT_ROOT}/include" "${STB_INCLUDE}" ${FFMPEG_INCLUDE_DIRS} ${FREETYPE_INCLUDE_DIRS})
target_link_libraries(epsydo PRIVATE
    glfw
    WebP::webp
    WebP::webpdemux
    cobbletext
    Freetype::Freetype
    ${FFMPEG_LIBRARIES}
    libzip::zip
    LibArchive::LibArchive
    filament
    backend
    filabridge
    filaflat
    geometry
    utils
    smol-v
    ibl
    abseil
    bluevk
    bluegl
    zstd
)

if(WIN32)
    set_target_properties(epsydo PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreaded)
    target_compile_definitions(epsydo PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_directories(epsydo PRIVATE "${FILAMENT_ROOT}/lib/x86_64/mt")
    target_link_libraries(epsydo PRIVATE
        opengl32
        gdi32
        user32
        shell32
        shlwapi
        ole32
        comctl32
        bcrypt
        advapi32
        dwmapi
        winmm
        windowscodecs
        secur32
        mfplat
        mfuuid
        strmiids
        psapi
        ws2_32
        winhttp
    )
    target_link_options(epsydo PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
    if(MSVC)
        target_compile_options(epsydo PRIVATE /Z7 /MP)
        target_link_options(epsydo PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF)
    endif()
endif()

# Data-safety tests. Not part of the normal build; run them with `./build.sh --test`.
# tests/data_safety_tests.cpp includes src/platform/win32_install.cpp itself, so that file is not listed here.
add_executable(epsydo_tests EXCLUDE_FROM_ALL
    tests/data_safety_tests.cpp
    src/core/compressed_file.cpp
    src/core/delete_plan.cpp
    src/explorer/explorer_context_menu.cpp
    src/core/favorites.cpp
    src/core/file_utils.cpp
    src/core/folder_index.cpp
    src/media/image_io.cpp
    src/core/item_selection.cpp
    src/core/libarchive_file.cpp
    src/core/logging.cpp
    src/media/media_art.cpp
    src/media/media_art_compositor.cpp
    src/media/media_art/itunes_media_art_provider.cpp
    src/media/media_art/media_art_provider.cpp
    src/media/media_art/tmdb_media_art_provider.cpp
    src/media/media_art/tvmaze_media_art_provider.cpp
    src/media/media_art/wikipedia_media_art_provider.cpp
    src/core/settings.cpp
    src/media/similar_images.cpp
    src/ui/container_layouts.cpp
    src/ui/ui_control.cpp
    src/ui/ui_input_router.cpp
    src/core/zip_file.cpp
    src/platform/win32_crash.cpp
    src/platform/win32_file_ops.cpp
    src/platform/win32_http.cpp
    src/platform/win32_system.cpp
)
target_compile_features(epsydo_tests PRIVATE cxx_std_20)
target_include_directories(epsydo_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(epsydo_tests SYSTEM PRIVATE "${STB_INCLUDE}")
target_link_libraries(epsydo_tests PRIVATE glfw WebP::webp WebP::webpdemux libzip::zip LibArchive::LibArchive)
if(WIN32)
    set_target_properties(epsydo_tests PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreaded)
    target_compile_definitions(epsydo_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(epsydo_tests PRIVATE /MP)
    endif()
    target_link_libraries(epsydo_tests PRIVATE
        gdi32
        user32
        shell32
        shlwapi
        ole32
        comctl32
        bcrypt
        advapi32
        dwmapi
        psapi
        winhttp
    )
endif()
