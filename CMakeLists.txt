cmake_minimum_required(VERSION 3.15)

project(HitmanMCP LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ZHMModSDK.dll and its import/static libraries use the static MSVC CRT (/MT).
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(GAME_INSTALL_PATH "" CACHE PATH "Path to the HITMAN 3 installation folder (optional, used by the install target).")

# Path to the extracted ZHMModSDK 4.2.1 development package.
set(ZHMMODSDK_DEV_DIR "${CMAKE_CURRENT_LIST_DIR}/DevPkg" CACHE PATH "ZHMModSDK DevPkg directory (contains include/, release/ and CMakeLists.txt).")
if(NOT EXISTS "${ZHMMODSDK_DEV_DIR}/CMakeLists.txt")
    set(ZHMMODSDK_DEV_DIR "${CMAKE_CURRENT_LIST_DIR}/../DevPkg")
endif()

set(ZHMMODSDK_DIST_DIR "${ZHMMODSDK_DEV_DIR}/release" CACHE PATH "ZHMModSDK release directory (bin/lib).")
set(ZHMMODSDK_INCLUDE_DIR "${ZHMMODSDK_DEV_DIR}/include" CACHE PATH "ZHMModSDK include directory.")

# DevPkg/CMakeLists.txt defines the imported ZHMModSDK target (plus fmt and imgui).
add_subdirectory("${ZHMMODSDK_DEV_DIR}" DevPkg)

file(GLOB_RECURSE SRC_FILES
        CONFIGURE_DEPENDS
        Src/*.cpp
        Src/*.c
        Src/*.hpp
        Src/*.h
)

add_library(HitmanMCP SHARED
        ${SRC_FILES}
)

target_include_directories(HitmanMCP PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Src
        ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty
)

target_compile_definitions(HitmanMCP PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        _CRT_SECURE_NO_WARNINGS
)

if(MSVC)
    target_compile_options(HitmanMCP PRIVATE /W3 /MP /bigobj /utf-8)
endif()

target_link_libraries(HitmanMCP PRIVATE
        ZHMModSDK
        implot
        ws2_32
        user32
        gdi32
        windowscodecs
        ole32
)

# Only install our own DLL. Deliberately do not install ZHMModSDK.dll so that
# the SDK already present in the game folder is never overwritten.
if(EXISTS "${GAME_INSTALL_PATH}/Retail/mods")
    install(FILES $<TARGET_FILE:HitmanMCP> DESTINATION "${GAME_INSTALL_PATH}/Retail/mods")
endif()
