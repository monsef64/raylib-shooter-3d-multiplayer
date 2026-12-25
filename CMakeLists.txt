cmake_minimum_required(VERSION 3.16)
project(raylib-shooter-3d-multiplayer LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Headless CI option: build only the simulation-core tests (no raylib/GPU).
option(BLOCKYARD_HEADLESS_TESTS_ONLY "Only build core_tests (skip raylib + game)" OFF)

# ---------------------------------------------------------------------------
# raylib: use a system install if present, otherwise fetch 5.5 from GitHub.
# ---------------------------------------------------------------------------
if(NOT BLOCKYARD_HEADLESS_TESTS_ONLY)
find_package(raylib 5.5 QUIET)
if(NOT raylib_FOUND)
    include(FetchContent)
    set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(BUILD_GAMES OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        raylib
        GIT_REPOSITORY https://github.com/raysan5/raylib.git
        GIT_TAG 5.5
    )
    FetchContent_MakeAvailable(raylib)
endif()
endif() # BLOCKYARD_HEADLESS_TESTS_ONLY (raylib fetch)

if(NOT BLOCKYARD_HEADLESS_TESTS_ONLY)
# ---------------------------------------------------------------------------
# Steamworks SDK (optional at build time, detected automatically).
# Look for a SDK root containing public/steam/steam_api.h (official layout
# and the mirror used by scripts/fetch_steamworks_sdk.sh) or include/steam/.
# Override with -DSTEAMWORKS_SDK_PATH=... or the STEAMWORKS_SDK_PATH env var.
# When no SDK is found the game builds with the LAN-UDP transport instead.
# ---------------------------------------------------------------------------
option(USE_STEAMWORKS "Build the Steamworks backend when the SDK is present" ON)
if(ANDROID)
    # The Android build is offline-only (no Steamworks): host/offline bots.
    set(USE_STEAMWORKS OFF CACHE BOOL "Build the Steamworks backend when the SDK is present" FORCE)
endif()
set(STEAMWORKS_SDK_PATH "" CACHE PATH "Steamworks SDK root (contains public/ or include/)")

set(_steam_include "")
set(_steam_lib "")
set(_steam_runtime_lib "")
if(USE_STEAMWORKS)
    set(_steam_candidates "")
    if(STEAMWORKS_SDK_PATH)
        list(APPEND _steam_candidates "${STEAMWORKS_SDK_PATH}")
    endif()
    if(DEFINED ENV{STEAMWORKS_SDK_PATH} AND NOT "$ENV{STEAMWORKS_SDK_PATH}" STREQUAL "")
        list(APPEND _steam_candidates "$ENV{STEAMWORKS_SDK_PATH}")
    endif()
    list(APPEND _steam_candidates "${CMAKE_SOURCE_DIR}/third_party/steamworks")

    if(WIN32)
        set(_steam_lib_rel "redistributable_bin/win64/steam_api64.lib")
        set(_steam_dll_rel "redistributable_bin/win64/steam_api64.dll")
    elseif(APPLE)
        set(_steam_lib_rel "redistributable_bin/osx/libsteam_api.dylib")
    else()
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|arm")
            set(_steam_lib_rel "redistributable_bin/linuxarm64/libsteam_api.so")
        else()
            set(_steam_lib_rel "redistributable_bin/linux64/libsteam_api.so")
        endif()
    endif()

    foreach(_cand IN LISTS _steam_candidates)
        if(EXISTS "${_cand}/public/steam/steam_api.h")
            set(_steam_include "${_cand}/public")
        elseif(EXISTS "${_cand}/include/steam/steam_api.h")
            set(_steam_include "${_cand}/include")
        else()
            continue()
        endif()
        if(EXISTS "${_cand}/${_steam_lib_rel}")
            set(_steam_lib "${_cand}/${_steam_lib_rel}")
            if(WIN32)
                set(_steam_runtime_lib "${_cand}/${_steam_dll_rel}")
            else()
                set(_steam_runtime_lib "${_cand}/${_steam_lib_rel}")
            endif()
            break()
        endif()
        set(_steam_include "")
    endforeach()
endif()

# ---------------------------------------------------------------------------
# Game executable
# ---------------------------------------------------------------------------
set(_game_sources
    src/main.cpp
    src/settings.cpp
    src/core/map.cpp
    src/core/protocol.cpp
    src/core/player_physics.cpp
    src/core/audio_synth.cpp
    src/core/fbx_model.cpp # FBX viewmodels: CPU loader/animation (ufbx)
    src/fbx_bridge.cpp     # FBX viewmodels: raylib meshes + skinning uploads
    third_party/ufbx/ufbx.c # vendored ufbx 0.25.0 (MIT/public-domain)
    src/net/transport_lan.cpp
    src/net/transport_steam.cpp # empty TU unless RC_USE_STEAM is defined
    src/ui/ui.cpp
)
# ufbx is a large third-party C file: don't drown the build log in its warnings.
if(MSVC)
    set_source_files_properties(third_party/ufbx/ufbx.c PROPERTIES COMPILE_OPTIONS "/W0")
else()
    set_source_files_properties(third_party/ufbx/ufbx.c PROPERTIES COMPILE_OPTIONS "-w")
endif()
if(ANDROID)
    # NativeActivity loads the game library by name (see android/AndroidManifest.xml).
    add_library(blockyard3d SHARED ${_game_sources})
else()
    add_executable(blockyard3d ${_game_sources})
endif()
target_include_directories(blockyard3d PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/third_party/raygui
    ${CMAKE_SOURCE_DIR}/third_party/ufbx
)
target_link_libraries(blockyard3d PRIVATE raylib)
if(ANDROID AND ANDROID_ABI MATCHES "64")
    # Android 15+ devices with 16 KB pages refuse to load (or even install)
    # libraries whose ELF LOAD segments are not 16 KB aligned. Aligning the
    # ZIP entries (zipalign -P 16) is not enough on its own: the linker must
    # emit 16 KB-aligned segments too.
    target_link_options(blockyard3d PRIVATE -Wl,-z,max-page-size=16384)
endif()
if(WIN32)
    target_link_libraries(blockyard3d PRIVATE ws2_32)
endif()

# Copy assets + steam_appid.txt next to the executable (dev convenience;
# install() below does the same for installed builds).
add_custom_command(TARGET blockyard3d POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_SOURCE_DIR}/assets $<TARGET_FILE_DIR:blockyard3d>/assets
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_SOURCE_DIR}/steam_appid.txt $<TARGET_FILE_DIR:blockyard3d>/steam_appid.txt
    COMMENT "Copying assets and steam_appid.txt next to the executable")

if(_steam_lib)
    target_compile_definitions(blockyard3d PRIVATE RC_USE_STEAM=1)
    target_include_directories(blockyard3d PRIVATE ${_steam_include})
    target_link_libraries(blockyard3d PRIVATE "${_steam_lib}")
    if(NOT WIN32 AND NOT APPLE)
        # Find libsteam_api.so sitting next to the executable at runtime.
        set_target_properties(blockyard3d PROPERTIES BUILD_RPATH "$ORIGIN")
    endif()
    if(_steam_runtime_lib AND EXISTS "${_steam_runtime_lib}")
        add_custom_command(TARGET blockyard3d POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${_steam_runtime_lib}" $<TARGET_FILE_DIR:blockyard3d>/
            COMMENT "Copying Steamworks runtime library next to the executable")
    endif()
    message(STATUS "Steamworks SDK found (${_steam_include}) - Steam backend ENABLED (AppID 480 Spacewar dev)")
else()
    message(WARNING "Steamworks SDK not found - building with LAN-UDP transport only. "
                    "Run scripts/fetch_steamworks_sdk.sh and re-configure to enable Steam lobbies/P2P.")
endif()

endif() # BLOCKYARD_HEADLESS_TESTS_ONLY (game)

# ---------------------------------------------------------------------------
# Tests: pure simulation core (no raylib/GPU/Steam required)
# ---------------------------------------------------------------------------
include(CTest)
if(BUILD_TESTING)
    add_executable(core_tests
        tests/core_tests.cpp
        src/core/map.cpp
        src/core/protocol.cpp
        src/core/player_physics.cpp
        src/core/audio_synth.cpp
        src/core/fbx_model.cpp
        third_party/ufbx/ufbx.c
        src/settings.cpp
    )
    target_include_directories(core_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/third_party/ufbx
    )
    target_compile_definitions(core_tests PRIVATE
        BLOCKYARD_FBX_FIXTURES="${CMAKE_SOURCE_DIR}/tests/fixtures"
    )
    add_test(NAME core_tests COMMAND core_tests)
    set_tests_properties(core_tests PROPERTIES WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
endif()

if(NOT BLOCKYARD_HEADLESS_TESTS_ONLY)
# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------
install(TARGETS blockyard3d RUNTIME DESTINATION bin)
install(DIRECTORY assets/ DESTINATION share/blockyard3d/assets)
install(FILES steam_appid.txt DESTINATION share/blockyard3d)
if(_steam_lib AND NOT WIN32)
    install(FILES "${_steam_lib}" DESTINATION bin)
endif()
if(_steam_runtime_lib AND WIN32 AND EXISTS "${_steam_runtime_lib}")
    install(FILES "${_steam_runtime_lib}" DESTINATION bin)
endif()
endif()
