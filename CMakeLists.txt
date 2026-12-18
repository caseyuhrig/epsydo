cmake_minimum_required(VERSION 3.24)
project(epsydo LANGUAGES CXX)

include(FetchContent)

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
find_path(STB_INCLUDE stb_image.h REQUIRED)
find_program(MATC matc HINTS "${FILAMENT_ROOT}/bin" REQUIRED)

set(MATERIAL_INCLUDES "")
foreach(name image thumb_grid star hud)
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
        src/platform_win32.cpp
        assets/epsydo.rc
    )
    set_source_files_properties(assets/epsydo.rc PROPERTIES
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/epsydo.ico"
    )
else()
    message(FATAL_ERROR "No platform backend implemented for this OS yet (add src/platform_<os>.cpp implementing src/platform.h).")
endif()

add_executable(epsydo
    src/main.cpp
    src/favorites.cpp
    src/folder_index.cpp
    src/folder_watcher.cpp
    src/image_io.cpp
    src/install.cpp
    src/metadata.cpp
    src/settings.cpp
    src/thumb_cache.cpp
    ${EPSYDO_PLATFORM_SOURCES}
    ${MATERIAL_INCLUDES}
)
target_compile_features(epsydo PRIVATE cxx_std_20)
target_include_directories(epsydo PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_include_directories(epsydo SYSTEM PRIVATE "${FILAMENT_ROOT}/include" "${STB_INCLUDE}")
target_link_libraries(epsydo PRIVATE
    glfw
    WebP::webp
    WebP::webpdemux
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
        ole32
        comctl32
        bcrypt
        advapi32
        dwmapi
        winmm
    )
    target_link_options(epsydo PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
    if(MSVC)
        target_compile_options(epsydo PRIVATE /Zi)
        target_link_options(epsydo PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF)
    endif()
endif()
