# Compiles the shaders of src/gfx/shaders to what the C++ code includes: cmake -P cmake/shaders.cmake
# The results are kept in the project, so that building it does not take the Vulkan SDK.
find_program(GLSLC glslc HINTS "$ENV{VULKAN_SDK}/Bin" REQUIRED)
set(FOLDER "${CMAKE_CURRENT_LIST_DIR}/../src/gfx/shaders")
file(GLOB SHADERS "${FOLDER}/*.comp" "${FOLDER}/*.vert" "${FOLDER}/*.frag")
foreach(SHADER IN LISTS SHADERS)
    cmake_path(GET SHADER EXTENSION LAST_ONLY KIND)
    if(KIND STREQUAL ".comp")
        cmake_path(REPLACE_EXTENSION SHADER .inc OUTPUT_VARIABLE RESULT)
    else()
        set(RESULT "${SHADER}.inc")
    endif()
    execute_process(COMMAND "${GLSLC}" --target-env=vulkan1.3 -O -mfmt=num -o "${RESULT}" "${SHADER}" COMMAND_ERROR_IS_FATAL ANY)
endforeach()
