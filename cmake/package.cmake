# Puts together the folder that is given to other people: the installer, our libraries and the compiler.
# It must never hold anything of the game: no generated code, no dumps, no keys.
# Called by the b2_package target with OUT, SOURCE, COMPILER (its folder), LAUNCHER, LIBRARIES, OBJECTS, STRIP, SDL, VOLK and VULKAN.

file(REMOVE_RECURSE "${OUT}")
set(engine "${OUT}/engine")
file(COPY "${LAUNCHER}" DESTINATION "${OUT}")
cmake_path(GET LAUNCHER FILENAME launcher_name)
# Without the debug information of SDL, which has the folders of who builds it
execute_process(COMMAND "${STRIP}" --strip-debug "${OUT}/${launcher_name}" COMMAND_ERROR_IS_FATAL ANY)

# Our code, compiled. Debug information would make it ten times larger; function names stay. Without it the symbols have other numbers, but the
# section that says who calls whom, which comes with the profile, keeps the old ones, and the linker crashes when it reads them.
file(COPY ${LIBRARIES} DESTINATION "${engine}/lib")
foreach(object IN LISTS OBJECTS)
    get_filename_component(name "${object}" NAME)
    file(COPY_FILE "${object}" "${engine}/lib/b2_runner_${name}")
endforeach()
file(GLOB compiled "${engine}/lib/*.a" "${engine}/lib/*.obj")
foreach(file IN LISTS compiled)
    execute_process(COMMAND "${STRIP}" --strip-debug --remove-section=.llvm.call-graph-profile "${file}" COMMAND_ERROR_IS_FATAL ANY)
endforeach()

# The headers that the translated game includes
foreach(header common/types.hpp runtime/recomp_helpers.hpp runtime/button_signs.hpp runtime/cheats.hpp runtime/cpu_context.hpp runtime/dispatch.hpp runtime/game_options.hpp
               runtime/memory.hpp hle/hle_registry.hpp)
    get_filename_component(folder "${header}" DIRECTORY)
    file(COPY "${SOURCE}/src/${header}" DESTINATION "${engine}/include/${folder}")
endforeach()

# What the game does most, for its compiler
file(COPY "${SOURCE}/profile/game.profdata" DESTINATION "${engine}")

# The part of llvm-mingw that compiles C++ for 64-bit Windows
set(compiler "${engine}/compiler")
file(COPY "${COMPILER}/bin/" DESTINATION "${compiler}/bin" FILES_MATCHING
     PATTERN "x86_64-w64-mingw32-clang++.exe" PATTERN "clang-[0-9]*.exe" PATTERN "ld.lld.exe" PATTERN "libLLVM-*.dll"
     PATTERN "libclang-cpp.dll" PATTERN "libc++.dll" PATTERN "libunwind.dll" PATTERN "libwinpthread-1.dll"
     PATTERN "mingw32-common.cfg" PATTERN "x86_64-w64-windows-gnu.cfg" PATTERN "x86_64-w64-mingw32*.cfg")
file(COPY "${COMPILER}/include" DESTINATION "${compiler}"
     PATTERN "*.idl" EXCLUDE PATTERN "ddk" EXCLUDE PATTERN "windows.*.h" EXCLUDE PATTERN "mshtml*" EXCLUDE)
file(COPY "${COMPILER}/x86_64-w64-mingw32/lib" DESTINATION "${compiler}/x86_64-w64-mingw32")
file(GLOB clang RELATIVE "${COMPILER}" "${COMPILER}/lib/clang/*")
file(COPY "${COMPILER}/${clang}/include" DESTINATION "${compiler}/${clang}")
file(COPY "${COMPILER}/${clang}/lib/windows/libclang_rt.builtins-x86_64.a" DESTINATION "${compiler}/${clang}/lib/windows")

# Licences of what is given out with it. A missing file stops the packaging.
file(COPY_FILE "${COMPILER}/LICENSE.TXT" "${compiler}/LICENSE.TXT")
file(MAKE_DIRECTORY "${OUT}/licenses")
file(COPY_FILE "${CMAKE_CURRENT_LIST_DIR}/../LICENSE" "${OUT}/licenses/Project Little Angels.txt")
file(COPY_FILE "${SDL}/LICENSE.txt" "${OUT}/licenses/SDL3.txt")
file(COPY_FILE "${SDL}/src/hidapi/LICENSE.txt" "${OUT}/licenses/SDL3-hidapi.txt")
file(COPY_FILE "${SDL}/src/hidapi/LICENSE-bsd.txt" "${OUT}/licenses/SDL3-hidapi-bsd.txt")
file(COPY_FILE "${SDL}/src/hidapi/LICENSE-orig.txt" "${OUT}/licenses/SDL3-hidapi-orig.txt")
file(COPY_FILE "${SDL}/src/video/yuv2rgb/LICENSE" "${OUT}/licenses/SDL3-yuv2rgb.txt")
file(COPY_FILE "${VOLK}/LICENSE.md" "${OUT}/licenses/volk.txt")
file(COPY_FILE "${VULKAN}/LICENSE.md" "${OUT}/licenses/Vulkan-Headers.txt")
file(COPY_FILE "${VULKAN}/LICENSES/Apache-2.0.txt" "${OUT}/licenses/Vulkan-Headers-Apache-2.0.txt")
file(COPY_FILE "${VULKAN}/LICENSES/MIT.txt" "${OUT}/licenses/Vulkan-Headers-MIT.txt")
file(COPY_FILE "${CMAKE_CURRENT_LIST_DIR}/../licenses/XeGTAO.txt" "${OUT}/licenses/XeGTAO.txt")
file(COPY_FILE "${CMAKE_CURRENT_LIST_DIR}/../licenses/FidelityFX.txt" "${OUT}/licenses/FidelityFX.txt")
# Windows headers and libraries of the compiler, which our programs are linked with as well
file(COPY "${COMPILER}/x86_64-w64-mingw32/share/mingw32/" DESTINATION "${OUT}/licenses/mingw-w64")
if(NOT EXISTS "${OUT}/licenses/mingw-w64/COPYING.MinGW-w64-runtime.txt")
    message(FATAL_ERROR "The licence of mingw-w64 is missing.")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/version.cmake")
file(WRITE "${OUT}/README.txt" "Project Little Angels
Version ${version}

Open ${launcher_name} and choose INSTALL. You need your own copy of
the game, Bayonetta 2 for the Switch: the dump of your cartridge (.xci), the dump
of the v1.2.0 update (.nsp) and the keys of your console (prod.keys). None of this
comes with the installer.

Afterwards the same program starts the game and changes its options. There is a
copy of it in the folder of the game.

While you play, F5 opens the same options over the game, and F6 cheats and all the
chapters. Before the first cheat, the save is copied to \"savedata before cheats\".

With a newer version of this folder, open its launcher and choose REBUILD.
It brings the installed game to that version without asking for the dumps again.
Saves and options stay.

Needed: 64-bit Windows 10 or 11, a processor with FMA3 (Intel Core since 2013,
AMD since 2012), a graphics card with Vulkan 1.3 and its newest driver, and
16 GB of free space.

This folder can be deleted after the installation.
")

# A mistake here would give out the game, so look at the result and not at the list above
file(GLOB_RECURSE everything RELATIVE "${OUT}" "${OUT}/*")
foreach(file IN LISTS everything)
    if(file MATCHES "recomp_(shard|fn_table|decls|hle)" OR file MATCHES "game_code" OR file MATCHES "\\.(keys|xci|nsp|nca|nso|cpk|dat|dtt|usm|tik)$"
       OR file MATCHES "b2_runner\\.exe")
        file(REMOVE_RECURSE "${OUT}")
        message(FATAL_ERROR "The package would contain ${file}, which comes from the game.")
    endif()
endforeach()
message(STATUS "Package ready: ${OUT}")
