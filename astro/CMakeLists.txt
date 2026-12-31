cmake_minimum_required(VERSION 3.16)
project(astro LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

find_package(Threads REQUIRED)

# LibRaw headers: bundled copy by default; the library is found on the system
# for host builds and is replaced by the bundled static target on Android.
set(ASTRO_LIBRAW_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/libraw" CACHE PATH "LibRaw include directory")
find_library(ASTRO_RAW_LIBRARY NAMES raw raw_r REQUIRED)

# ---------------------------------------------------------------- M3: GPU backends
set(ASTRO_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(ASTRO_SHADER_DEPS "")
set(ASTRO_GPU_DEFS "")
set(ASTRO_GPU_LIBS "")
set(ASTRO_GPU_INCLUDES "")

# GLES 3.1 Compute (reserve backend): shader text is embedded as a raw string.
set(ASTRO_GLES_SRC_HEADER "${ASTRO_GENERATED_DIR}/astro/stack_gles_src.h")
add_custom_command(
    OUTPUT "${ASTRO_GLES_SRC_HEADER}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${ASTRO_GENERATED_DIR}/astro"
    COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/core/shaders/stack_gles.comp
            -DOUTPUT=${ASTRO_GLES_SRC_HEADER} -DSYMBOL=kStackGlesSrc
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/text2header.cmake
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/core/shaders/stack_gles.comp
             ${CMAKE_CURRENT_SOURCE_DIR}/cmake/text2header.cmake
    COMMENT "Embedding GLES compute shader"
    VERBATIM)
list(APPEND ASTRO_SHADER_DEPS "${ASTRO_GLES_SRC_HEADER}")

set(ASTRO_DZ_GLES_SRC_HEADER "${ASTRO_GENERATED_DIR}/astro/drizzle_gles_src.h")
add_custom_command(
    OUTPUT "${ASTRO_DZ_GLES_SRC_HEADER}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${ASTRO_GENERATED_DIR}/astro"
    COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/core/shaders/drizzle_gles.comp
            -DOUTPUT=${ASTRO_DZ_GLES_SRC_HEADER} -DSYMBOL=kDrizzleGlesSrc
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/text2header.cmake
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/core/shaders/drizzle_gles.comp
             ${CMAKE_CURRENT_SOURCE_DIR}/cmake/text2header.cmake
    COMMENT "Embedding GLES drizzle shader"
    VERBATIM)
list(APPEND ASTRO_SHADER_DEPS "${ASTRO_DZ_GLES_SRC_HEADER}")

# Vulkan Compute (primary backend): SPIR-V is compiled by glslc when present;
# otherwise the checked-in fallback header astro/stack_comp_spv.h is used.
find_package(Vulkan QUIET)
find_program(ASTRO_GLSL_COMPILER glslc)
if(Vulkan_FOUND)
    list(APPEND ASTRO_GPU_DEFS ASTRO_HAVE_VULKAN)
    list(APPEND ASTRO_GPU_LIBS Vulkan::Vulkan)
    if(ASTRO_GLSL_COMPILER)
        set(ASTRO_SPV_FILE "${ASTRO_GENERATED_DIR}/stack.comp.spv")
        set(ASTRO_SPV_HEADER "${ASTRO_GENERATED_DIR}/astro/stack_comp_spv.h")
        add_custom_command(
            OUTPUT "${ASTRO_SPV_HEADER}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${ASTRO_GENERATED_DIR}/astro"
            COMMAND "${ASTRO_GLSL_COMPILER}" --target-env=vulkan1.0 -O
                    -o "${ASTRO_SPV_FILE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/shaders/stack.comp"
            COMMAND ${CMAKE_COMMAND} -DINPUT=${ASTRO_SPV_FILE} -DOUTPUT=${ASTRO_SPV_HEADER}
                    -DSYMBOL=kStackCompSpv -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/spv2header.cmake
            DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/core/shaders/stack.comp
                     ${CMAKE_CURRENT_SOURCE_DIR}/cmake/spv2header.cmake
            COMMENT "Compiling Vulkan compute shader to SPIR-V"
            VERBATIM)
        list(APPEND ASTRO_SHADER_DEPS "${ASTRO_SPV_HEADER}")
        set(ASTRO_DZ_SPV_FILE "${ASTRO_GENERATED_DIR}/drizzle.comp.spv")
        set(ASTRO_DZ_SPV_HEADER "${ASTRO_GENERATED_DIR}/astro/drizzle_comp_spv.h")
        add_custom_command(
            OUTPUT "${ASTRO_DZ_SPV_HEADER}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${ASTRO_GENERATED_DIR}/astro"
            COMMAND "${ASTRO_GLSL_COMPILER}" --target-env=vulkan1.0 -O
                    -o "${ASTRO_DZ_SPV_FILE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/shaders/drizzle.comp"
            COMMAND ${CMAKE_COMMAND} -DINPUT=${ASTRO_DZ_SPV_FILE} -DOUTPUT=${ASTRO_DZ_SPV_HEADER}
                    -DSYMBOL=kDrizzleCompSpv -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/spv2header.cmake
            DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/core/shaders/drizzle.comp
                     ${CMAKE_CURRENT_SOURCE_DIR}/cmake/spv2header.cmake
            COMMENT "Compiling Vulkan drizzle shader to SPIR-V"
            VERBATIM)
        list(APPEND ASTRO_SHADER_DEPS "${ASTRO_DZ_SPV_HEADER}")
        message(STATUS "astro: Vulkan compute enabled (glslc: ${ASTRO_GLSL_COMPILER})")
    else()
        message(STATUS "astro: Vulkan compute enabled (glslc not found, using checked-in SPIR-V header)")
    endif()
    list(APPEND ASTRO_GPU_INCLUDES "${ASTRO_GENERATED_DIR}")
else()
    message(STATUS "astro: Vulkan not found — Vulkan backend disabled")
endif()

# EGL + GLES 3.1 headers/libs.
find_path(ASTRO_EGL_INCLUDE_DIR EGL/egl.h)
find_library(ASTRO_EGL_LIBRARY NAMES EGL)
find_path(ASTRO_GLES3_INCLUDE_DIR GLES3/gl31.h)
find_library(ASTRO_GLESV2_LIBRARY NAMES GLESv3 GLESv2)
if(ASTRO_EGL_INCLUDE_DIR AND ASTRO_EGL_LIBRARY AND ASTRO_GLES3_INCLUDE_DIR AND ASTRO_GLESV2_LIBRARY)
    list(APPEND ASTRO_GPU_DEFS ASTRO_HAVE_GLES)
    list(APPEND ASTRO_GPU_LIBS "${ASTRO_EGL_LIBRARY}" "${ASTRO_GLESV2_LIBRARY}")
    list(APPEND ASTRO_GPU_INCLUDES "${ASTRO_EGL_INCLUDE_DIR}" "${ASTRO_GLES3_INCLUDE_DIR}")
    message(STATUS "astro: OpenGL ES 3.1 compute enabled (EGL + GLESv2 found)")
else()
    message(STATUS "astro: EGL/GLESv2 not found — GLES backend disabled")
endif()

if(ASTRO_GPU_INCLUDES OR ASTRO_SHADER_DEPS)
    add_custom_target(astro_shaders DEPENDS ${ASTRO_SHADER_DEPS})
endif()

add_library(astro_core STATIC
    core/src/raw_loader.cpp
    core/src/image_io.cpp
    core/src/session.cpp
    core/src/canvas.cpp
    core/src/registration.cpp
    core/src/calibration.cpp
    core/src/stack.cpp
    core/src/drizzle.cpp
    core/src/stack_vulkan.cpp
    core/src/stack_gles.cpp
    core/src/develop.cpp
)
if(TARGET astro_shaders)
    add_dependencies(astro_core astro_shaders)
endif()
target_include_directories(astro_core PUBLIC
    ${ASTRO_GPU_INCLUDES}
    "${ASTRO_GENERATED_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/core/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
    "${ASTRO_LIBRAW_INCLUDE_DIR}"
)
target_compile_definitions(astro_core PUBLIC ${ASTRO_GPU_DEFS})
target_link_libraries(astro_core PUBLIC "${ASTRO_RAW_LIBRARY}" Threads::Threads ${ASTRO_GPU_LIBS})
target_compile_options(astro_core PRIVATE -O3 -Wall -Wextra -Wno-unused-parameter)

add_executable(astro-cli cli/main.cpp)
target_link_libraries(astro-cli PRIVATE astro_core)
target_compile_options(astro-cli PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
