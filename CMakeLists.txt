cmake_minimum_required(VERSION 3.24)
project(b2recomp VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(FetchContent)

# Phase 3 Graphics Dependencies (Hybrid: FetchContent for headers/volk/SDL3; local Vulkan SDK for validation layers & spirv-val)
FetchContent_Declare(
    vulkan_headers
    GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
    GIT_TAG        v1.4.370
    GIT_SHALLOW    TRUE
)

set(VOLK_PULL_IN_VULKAN OFF CACHE BOOL "" FORCE)
if(WIN32)
    set(VOLK_STATIC_DEFINES VK_USE_PLATFORM_WIN32_KHR CACHE STRING "" FORCE)
endif()
FetchContent_Declare(
    volk
    GIT_REPOSITORY https://github.com/zeux/volk.git
    GIT_TAG        vulkan-sdk-1.4.370.0
    GIT_SHALLOW    TRUE
)

set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG        release-3.4.22
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(vulkan_headers volk SDL3)
target_link_libraries(volk PUBLIC Vulkan::Headers)

# Common compiler warnings
add_library(b2_warnings INTERFACE)
if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(b2_warnings INTERFACE /W4 /permissive- /utf-8)
else()
    target_compile_options(b2_warnings INTERFACE -Wall -Wextra -Wpedantic)
endif()
if(WIN32)
    target_compile_definitions(b2_warnings INTERFACE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# What the game and our code do most was written down while it was played, and the compiler makes that faster. docs/notas-tecnicas.md says
# how to do it again. Other compilers may not read it. On the computer of the user, src/install/game_build.cpp also links the game with LTO.
if(MINGW)
    option(B2_RECORD_PROFILE "Build a game that writes down what it does most" OFF)
    if(B2_RECORD_PROFILE)
        add_compile_definitions(B2_RECORD_PROFILE)
        add_link_options(-fprofile-generate)
        set(profile_options -fprofile-generate)
    else()
        set(profile_options "-fprofile-use=${CMAKE_SOURCE_DIR}/profile/game.profdata" -Wno-backend-plugin)  # Code that changed since then is no mistake
    endif()
    # Names of functions with the name of their file and not of its folder, which is another one on each computer
    list(APPEND profile_options "SHELL:-mllvm -static-func-full-module-prefix=false")
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:${profile_options}>")
endif()

# Core clean-room libraries
add_custom_target(b2_version
    COMMAND ${CMAKE_COMMAND} "-DSOURCE=${CMAKE_SOURCE_DIR}" "-DVERSION_CODE=${CMAKE_BINARY_DIR}/version.cpp" -P "${CMAKE_SOURCE_DIR}/cmake/version.cmake"
    BYPRODUCTS "${CMAKE_BINARY_DIR}/version.cpp"
    VERBATIM
)
add_library(b2_common STATIC
    src/common/lz4.cpp
    "${CMAKE_BINARY_DIR}/version.cpp"
)
add_dependencies(b2_common b2_version)
target_include_directories(b2_common PUBLIC src)
target_link_libraries(b2_common PUBLIC b2_warnings)
# Every program takes and passes paths as UTF-8, so that any folder name works
if(MINGW)
    enable_language(RC)  # This linker takes manifests only as a resource
    target_sources(b2_common INTERFACE "${CMAKE_SOURCE_DIR}/src/platform/utf8_manifest.rc")
elseif(WIN32)
    target_sources(b2_common INTERFACE "${CMAKE_SOURCE_DIR}/src/platform/utf8.manifest")
endif()

add_library(b2_loader STATIC
    src/loader/nso.cpp
    src/loader/mod0.cpp
    src/loader/eh_frame.cpp
)
target_include_directories(b2_loader PUBLIC src)
target_link_libraries(b2_loader PUBLIC b2_common b2_warnings)

add_library(b2_aarch64 STATIC
    src/aarch64/decode.cpp
    src/aarch64/format.cpp
)
target_include_directories(b2_aarch64 PUBLIC src)
target_link_libraries(b2_aarch64 PUBLIC b2_common b2_warnings)

add_library(b2_analysis STATIC
    src/analysis/program.cpp
)
target_include_directories(b2_analysis PUBLIC src)
target_link_libraries(b2_analysis PUBLIC b2_loader b2_aarch64 b2_common b2_warnings)

add_library(b2_runtime STATIC
    src/runtime/button_signs.cpp
    src/runtime/cheats.cpp
    src/runtime/memory.cpp
    src/runtime/dispatch.cpp
    src/runtime/game_clock.cpp
    src/runtime/game_options.cpp
    src/runtime/image_loader.cpp
)
target_include_directories(b2_runtime PUBLIC src)
target_link_libraries(b2_runtime PUBLIC b2_loader b2_common b2_warnings)
if(WIN32)
    target_link_libraries(b2_runtime PUBLIC dbghelp)
endif()

add_library(b2_platform STATIC
    src/platform/options.cpp
    src/platform/host_input.cpp
    src/platform/host_audio.cpp
    src/platform/settings.cpp
)
target_include_directories(b2_platform PUBLIC src)
target_link_libraries(b2_platform PUBLIC b2_common SDL3::SDL3-static b2_warnings)

# The options as a menu, for the launcher and over the game
add_library(b2_menu STATIC
    src/menu/canvas.cpp
    src/menu/chapters.cpp
    src/menu/controls.cpp
    src/menu/game_menu.cpp
    src/menu/option_list.cpp
)
target_include_directories(b2_menu PUBLIC src)
target_link_libraries(b2_menu PUBLIC b2_platform b2_common SDL3::SDL3-static b2_warnings d2d1 d3d11 dxgi dwrite dxguid)

add_library(b2_gfx STATIC
    src/gfx/gpu_caps.cpp
    src/gfx/vk_context.cpp
    src/gfx/tegra_swizzle.cpp
    src/gfx/astc_decoder.cpp
    src/gfx/button_icons.cpp
    src/gfx/button_pictures.cpp
    src/gfx/maxwell_shader.cpp
    src/gfx/menu_output.cpp
    src/gfx/nvn_vulkan.cpp
    src/gfx/picture_motion.cpp
    src/gfx/picture_presenter.cpp
    src/gfx/shader_parts.cpp
    src/gfx/image_memory.cpp
    src/gfx/larger_pictures.cpp
    src/gfx/ambient_occlusion.cpp
    src/gfx/scene_upscaler.cpp
    src/gfx/upscaler.cpp
    src/gfx/texture_decoder.cpp
    src/gfx/texture_convert.cpp
    src/gfx/window_output.cpp
)
target_include_directories(b2_gfx PUBLIC src)
target_include_directories(b2_gfx SYSTEM PRIVATE third_party/fidelityfx/api/include third_party/fidelityfx/upscalers/include)
target_link_libraries(b2_gfx PUBLIC b2_menu b2_platform b2_runtime b2_common volk Vulkan::Headers SDL3::SDL3-static b2_warnings)

add_library(b2_hle STATIC
    src/hle/hle_registry.cpp
    src/hle/hle_libc.cpp
    src/hle/hle_os.cpp
    src/hle/hle_mem_util.cpp
    src/hle/hle_fs.cpp
    src/hle/hle_platform.cpp
    src/hle/hle_graphics_stub.cpp
    src/hle/hle_net_stubs.cpp
)
target_include_directories(b2_hle PUBLIC src)
target_link_libraries(b2_hle PUBLIC b2_gfx b2_platform b2_runtime b2_common b2_warnings)

add_library(b2_recomp_lib STATIC
    src/recomp/game_patches.cpp
    src/recomp/lifter.cpp
)
target_include_directories(b2_recomp_lib PUBLIC src)
target_link_libraries(b2_recomp_lib PUBLIC b2_analysis b2_loader b2_aarch64 b2_common b2_warnings)

# Phase 0/1 tool: Binary Reconnaissance & CFG/Jump-Table Analyzer
add_executable(b2_analyze
    src/tools/b2_analyze/main.cpp
)
target_link_libraries(b2_analyze PRIVATE b2_analysis b2_loader b2_aarch64 b2_common b2_warnings)

# Phase 1C tool: Clean-Room AArch64 -> C++20 Static Recompiler
add_executable(b2_recomp
    src/tools/b2_recomp/main.cpp
)
target_link_libraries(b2_recomp PRIVATE b2_recomp_lib b2_analysis b2_loader b2_aarch64 b2_common b2_warnings)

# Installer: reads the game from the user's own dumps, translates it and compiles it on their computer
add_library(b2_install STATIC
    src/install/source.cpp
    src/install/game_package.cpp
    src/install/game_build.cpp
    src/install/installer.cpp
    src/install/download.cpp
)
target_include_directories(b2_install PUBLIC src)
target_link_libraries(b2_install PUBLIC b2_recomp_lib b2_loader b2_platform b2_common b2_warnings bcrypt version winhttp)

# Installs the game and then starts it
add_executable(b2_launcher WIN32
    src/tools/b2_launcher/main.cpp
    src/tools/b2_launcher/launcher.cpp
    src/tools/b2_launcher/shortcut.cpp
    src/tools/b2_launcher/sound.cpp
    src/tools/b2_launcher/synth.cpp
    src/tools/b2_launcher/launcher.rc
)
target_link_libraries(b2_launcher PRIVATE b2_install b2_gfx b2_menu b2_platform b2_common b2_warnings ole32 shell32 uuid)
set_target_properties(b2_launcher PROPERTIES OUTPUT_NAME "Project Little Angels")
if(MINGW)
    target_link_options(b2_launcher PRIVATE "-Wl,-Xlink=/pdbaltpath:Project Little Angels.pdb")  # Without the folders of who builds it
endif()

# Builds build/<preset>/b2recomp-setup, the folder to give to other people. It holds nothing of the game.
if(MINGW)
    add_library(b2_runner_main OBJECT src/tools/b2_runner/main.cpp)
    target_link_libraries(b2_runner_main PRIVATE b2_hle b2_runtime b2_loader b2_common b2_warnings)
    cmake_path(GET CMAKE_CXX_COMPILER PARENT_PATH B2_COMPILER_BIN)
    cmake_path(GET B2_COMPILER_BIN PARENT_PATH B2_COMPILER_DIR)
    set(B2_PACKAGE_LIBRARIES b2_hle b2_gfx b2_menu b2_platform b2_runtime b2_loader b2_common volk SDL3-static)
    list(TRANSFORM B2_PACKAGE_LIBRARIES REPLACE "(.+)" "$<TARGET_FILE:\\1>" OUTPUT_VARIABLE B2_PACKAGE_FILES)
    add_custom_target(b2_package
        COMMAND ${CMAKE_COMMAND} "-DOUT=${CMAKE_BINARY_DIR}/b2recomp-setup" "-DSOURCE=${CMAKE_SOURCE_DIR}"
                "-DCOMPILER=${B2_COMPILER_DIR}" "-DLAUNCHER=$<TARGET_FILE:b2_launcher>" "-DLIBRARIES=${B2_PACKAGE_FILES}"
                "-DOBJECTS=$<TARGET_OBJECTS:b2_runner_main>" "-DSTRIP=${CMAKE_STRIP}" "-DSDL=${sdl3_SOURCE_DIR}"
                "-DVOLK=${volk_SOURCE_DIR}" "-DVULKAN=${vulkan_headers_SOURCE_DIR}" -P "${CMAKE_SOURCE_DIR}/cmake/package.cmake"
        DEPENDS b2_launcher b2_runner_main ${B2_PACKAGE_LIBRARIES}
        VERBATIM
    )
endif()

# Optional: include generated game code + Phase 2 runner executable
option(B2_BUILD_GENERATED "Build statically recompiled Bayonetta 2 game code" OFF)
set(B2_GENERATED_DIR "${CMAKE_SOURCE_DIR}/generated" CACHE PATH "Path to generated C++20 shards")
if(B2_BUILD_GENERATED AND EXISTS "${B2_GENERATED_DIR}/CMakeLists.txt")
    add_subdirectory("${B2_GENERATED_DIR}" "${CMAKE_BINARY_DIR}/generated")
    if(EXISTS "${B2_GENERATED_DIR}/recomp_hle_trampolines.cpp")
        add_executable(b2_runner
            src/tools/b2_runner/main.cpp
            "${B2_GENERATED_DIR}/recomp_hle_trampolines.cpp"
        )
        target_link_libraries(b2_runner PRIVATE b2_game_code b2_hle b2_runtime b2_loader b2_common b2_warnings)
        if(WIN32)
            target_link_libraries(b2_runner PRIVATE winmm)
        endif()
    endif()
endif()

# Tests
enable_testing()
add_executable(b2_tests
    tests/test_loader_and_decode.cpp
)
target_link_libraries(b2_tests PRIVATE b2_recomp_lib b2_hle b2_runtime b2_analysis b2_loader b2_aarch64 b2_common b2_warnings)
add_test(NAME b2_tests COMMAND b2_tests)

add_executable(b2_isa_tests
    tests/test_isa_semantics.cpp
)
target_link_libraries(b2_isa_tests PRIVATE b2_hle b2_runtime b2_recomp_lib b2_analysis b2_loader b2_aarch64 b2_common b2_warnings)
add_test(NAME b2_isa_tests COMMAND b2_isa_tests)

add_executable(b2_gfx_tests
    tests/test_gfx.cpp
)
target_link_libraries(b2_gfx_tests PRIVATE b2_gfx b2_runtime b2_common b2_warnings)
add_test(NAME b2_gfx_tests COMMAND b2_gfx_tests)

add_executable(b2_platform_tests
    tests/test_platform.cpp
)
target_link_libraries(b2_platform_tests PRIVATE b2_platform b2_common b2_warnings)
add_test(NAME b2_platform_tests COMMAND b2_platform_tests)

add_executable(b2_install_tests
    tests/test_install.cpp
)
target_link_libraries(b2_install_tests PRIVATE b2_install b2_common b2_warnings)
add_test(NAME b2_install_tests COMMAND b2_install_tests)

add_executable(b2_launcher_tests
    tests/test_launcher.cpp
    src/tools/b2_launcher/shortcut.cpp
    src/tools/b2_launcher/synth.cpp
)
target_include_directories(b2_launcher_tests PRIVATE src)
target_link_libraries(b2_launcher_tests PRIVATE b2_common b2_warnings ole32 shell32 uuid)
add_test(NAME b2_launcher_tests COMMAND b2_launcher_tests)

add_executable(b2_menu_tests
    tests/test_menu.cpp
)
target_link_libraries(b2_menu_tests PRIVATE b2_menu b2_platform b2_common b2_warnings)
add_test(NAME b2_menu_tests COMMAND b2_menu_tests)

add_executable(b2_fs_tests
    tests/test_hle_fs.cpp
)
target_link_libraries(b2_fs_tests PRIVATE b2_hle b2_runtime b2_common b2_warnings)
add_test(NAME b2_fs_tests COMMAND b2_fs_tests)

add_executable(b2_hid_tests
    tests/test_hle_hid.cpp
)
target_link_libraries(b2_hid_tests PRIVATE b2_hle b2_runtime b2_common b2_warnings)
add_test(NAME b2_hid_tests COMMAND b2_hid_tests)
