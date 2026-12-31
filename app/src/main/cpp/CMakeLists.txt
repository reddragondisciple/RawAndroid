cmake_minimum_required(VERSION 3.22.1)
project(raw_engine LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

get_filename_component(THIRD_PARTY "${CMAKE_CURRENT_SOURCE_DIR}/../../../../third_party" ABSOLUTE)
set(LIBRAW_DIR "${THIRD_PARTY}/libraw")

# ---------------------------------------------------------------------------
# libjpeg-turbo (static, C only, no SIMD) - needed by LibRaw for lossy DNG etc.
# libjpeg-turbo refuses add_subdirectory(), so it is built as an external
# project with the same NDK toolchain and installed into the build tree.
# ---------------------------------------------------------------------------
include(ExternalProject)
set(JPEG_INSTALL_DIR "${CMAKE_BINARY_DIR}/libjpeg-install")
ExternalProject_Add(libjpeg_turbo
    SOURCE_DIR "${THIRD_PARTY}/libjpeg-turbo"
    BINARY_DIR "${CMAKE_BINARY_DIR}/libjpeg-build"
    INSTALL_DIR "${JPEG_INSTALL_DIR}"
    CMAKE_ARGS
        "-DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}"
        "-DANDROID_ABI=${ANDROID_ABI}"
        "-DANDROID_PLATFORM=${ANDROID_PLATFORM}"
        "-DCMAKE_BUILD_TYPE=Release"
        "-DENABLE_SHARED=OFF"
        "-DENABLE_STATIC=ON"
        "-DWITH_SIMD=OFF"
        "-DWITH_TURBOJPEG=OFF"
        "-DWITH_TOOLS=OFF"
        "-DWITH_TESTS=OFF"
        "-DWITH_12BIT=OFF"
        "-DWITH_JAVA=OFF"
        "-DCMAKE_INSTALL_PREFIX=${JPEG_INSTALL_DIR}"
        "-DCMAKE_INSTALL_LIBDIR=lib"
    INSTALL_COMMAND "${CMAKE_COMMAND}" --install . --prefix "${JPEG_INSTALL_DIR}"
    BUILD_BYPRODUCTS "${JPEG_INSTALL_DIR}/lib/libjpeg.a"
    EXCLUDE_FROM_ALL TRUE
)
file(MAKE_DIRECTORY "${JPEG_INSTALL_DIR}/include")
add_library(jpeg-static STATIC IMPORTED GLOBAL)
set_target_properties(jpeg-static PROPERTIES
    IMPORTED_LOCATION "${JPEG_INSTALL_DIR}/lib/libjpeg.a"
    INTERFACE_INCLUDE_DIRECTORIES "${JPEG_INSTALL_DIR}/include"
)
add_dependencies(jpeg-static libjpeg_turbo)

# ---------------------------------------------------------------------------
# LibRaw 0.22.x (thread-safe build, i.e. without LIBRAW_NOTHREADS)
# ---------------------------------------------------------------------------
set(LIBRAW_SOURCES
    "${LIBRAW_DIR}/src/decoders/canon_600.cpp"
    "${LIBRAW_DIR}/src/decoders/crx.cpp"
    "${LIBRAW_DIR}/src/decoders/decoders_dcraw.cpp"
    "${LIBRAW_DIR}/src/decoders/decoders_libraw.cpp"
    "${LIBRAW_DIR}/src/decoders/decoders_libraw_dcrdefs.cpp"
    "${LIBRAW_DIR}/src/decoders/dng.cpp"
    "${LIBRAW_DIR}/src/decoders/fp_dng.cpp"
    "${LIBRAW_DIR}/src/decoders/fuji_compressed.cpp"
    "${LIBRAW_DIR}/src/decoders/generic.cpp"
    "${LIBRAW_DIR}/src/decoders/kodak_decoders.cpp"
    "${LIBRAW_DIR}/src/decoders/load_mfbacks.cpp"
    "${LIBRAW_DIR}/src/decoders/olympus14.cpp"
    "${LIBRAW_DIR}/src/decoders/pana8.cpp"
    "${LIBRAW_DIR}/src/decoders/smal.cpp"
    "${LIBRAW_DIR}/src/decoders/sonycc.cpp"
    "${LIBRAW_DIR}/src/decoders/unpack.cpp"
    "${LIBRAW_DIR}/src/decoders/unpack_thumb.cpp"
    "${LIBRAW_DIR}/src/decompressors/losslessjpeg.cpp"
    "${LIBRAW_DIR}/src/demosaic/aahd_demosaic.cpp"
    "${LIBRAW_DIR}/src/demosaic/ahd_demosaic.cpp"
    "${LIBRAW_DIR}/src/demosaic/dcb_demosaic.cpp"
    "${LIBRAW_DIR}/src/demosaic/dht_demosaic.cpp"
    "${LIBRAW_DIR}/src/demosaic/misc_demosaic.cpp"
    "${LIBRAW_DIR}/src/demosaic/xtrans_demosaic.cpp"
    "${LIBRAW_DIR}/src/integration/dngsdk_glue.cpp"
    "${LIBRAW_DIR}/src/integration/rawspeed_glue.cpp"
    "${LIBRAW_DIR}/src/libraw_c_api.cpp"
    "${LIBRAW_DIR}/src/libraw_datastream.cpp"
    "${LIBRAW_DIR}/src/metadata/adobepano.cpp"
    "${LIBRAW_DIR}/src/metadata/canon.cpp"
    "${LIBRAW_DIR}/src/metadata/ciff.cpp"
    "${LIBRAW_DIR}/src/metadata/cr3_parser.cpp"
    "${LIBRAW_DIR}/src/metadata/epson.cpp"
    "${LIBRAW_DIR}/src/metadata/exif_gps.cpp"
    "${LIBRAW_DIR}/src/metadata/fuji.cpp"
    "${LIBRAW_DIR}/src/metadata/hasselblad_model.cpp"
    "${LIBRAW_DIR}/src/metadata/identify.cpp"
    "${LIBRAW_DIR}/src/metadata/identify_tools.cpp"
    "${LIBRAW_DIR}/src/metadata/kodak.cpp"
    "${LIBRAW_DIR}/src/metadata/leica.cpp"
    "${LIBRAW_DIR}/src/metadata/makernotes.cpp"
    "${LIBRAW_DIR}/src/metadata/mediumformat.cpp"
    "${LIBRAW_DIR}/src/metadata/minolta.cpp"
    "${LIBRAW_DIR}/src/metadata/misc_parsers.cpp"
    "${LIBRAW_DIR}/src/metadata/nikon.cpp"
    "${LIBRAW_DIR}/src/metadata/normalize_model.cpp"
    "${LIBRAW_DIR}/src/metadata/olympus.cpp"
    "${LIBRAW_DIR}/src/metadata/p1.cpp"
    "${LIBRAW_DIR}/src/metadata/pentax.cpp"
    "${LIBRAW_DIR}/src/metadata/samsung.cpp"
    "${LIBRAW_DIR}/src/metadata/sony.cpp"
    "${LIBRAW_DIR}/src/metadata/tiff.cpp"
    "${LIBRAW_DIR}/src/postprocessing/aspect_ratio.cpp"
    "${LIBRAW_DIR}/src/postprocessing/dcraw_process.cpp"
    "${LIBRAW_DIR}/src/postprocessing/mem_image.cpp"
    "${LIBRAW_DIR}/src/postprocessing/postprocessing_aux.cpp"
    "${LIBRAW_DIR}/src/postprocessing/postprocessing_utils.cpp"
    "${LIBRAW_DIR}/src/postprocessing/postprocessing_utils_dcrdefs.cpp"
    "${LIBRAW_DIR}/src/preprocessing/ext_preprocess.cpp"
    "${LIBRAW_DIR}/src/preprocessing/raw2image.cpp"
    "${LIBRAW_DIR}/src/preprocessing/subtract_black.cpp"
    "${LIBRAW_DIR}/src/tables/cameralist.cpp"
    "${LIBRAW_DIR}/src/tables/colorconst.cpp"
    "${LIBRAW_DIR}/src/tables/colordata.cpp"
    "${LIBRAW_DIR}/src/tables/wblists.cpp"
    "${LIBRAW_DIR}/src/utils/curves.cpp"
    "${LIBRAW_DIR}/src/utils/decoder_info.cpp"
    "${LIBRAW_DIR}/src/utils/init_close_utils.cpp"
    "${LIBRAW_DIR}/src/utils/open.cpp"
    "${LIBRAW_DIR}/src/utils/phaseone_processing.cpp"
    "${LIBRAW_DIR}/src/utils/read_utils.cpp"
    "${LIBRAW_DIR}/src/utils/thumb_utils.cpp"
    "${LIBRAW_DIR}/src/utils/utils_dcraw.cpp"
    "${LIBRAW_DIR}/src/utils/utils_libraw.cpp"
    "${LIBRAW_DIR}/src/write/apply_profile.cpp"
    "${LIBRAW_DIR}/src/write/file_write.cpp"
    "${LIBRAW_DIR}/src/write/tiff_writer.cpp"
    "${LIBRAW_DIR}/src/x3f/x3f_parse_process.cpp"
    "${LIBRAW_DIR}/src/x3f/x3f_utils_patched.cpp"
)

add_library(raw STATIC ${LIBRAW_SOURCES})
target_include_directories(raw PUBLIC
    "${LIBRAW_DIR}"
    "${LIBRAW_DIR}/libraw"
    "${LIBRAW_DIR}/internal"
)
target_compile_definitions(raw PRIVATE USE_JPEG USE_ZLIB)
target_compile_options(raw PRIVATE -w -O3)
target_link_libraries(raw PUBLIC jpeg-static z m)

# ---------------------------------------------------------------------------
# JNI library
# ---------------------------------------------------------------------------
add_library(raw_engine SHARED
    raw_engine.cpp
    pipeline.cpp
)
target_compile_options(raw_engine PRIVATE -O3 -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(raw_engine PRIVATE raw jnigraphics log)

# ---------------------------------------------------------------------------
# astro_engine: astro-core + JNI bridge for the Astrophotography screen (M4)
# ---------------------------------------------------------------------------
set(ASTRO_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../astro/core")
set(ASTRO_THIRD_PARTY "${CMAKE_CURRENT_SOURCE_DIR}/../../../../astro/third_party")
add_library(astro_engine SHARED
    astro_jni.cpp
    "${ASTRO_CORE_DIR}/src/raw_loader.cpp"
    "${ASTRO_CORE_DIR}/src/image_io.cpp"
    "${ASTRO_CORE_DIR}/src/session.cpp"
    "${ASTRO_CORE_DIR}/src/canvas.cpp"
    "${ASTRO_CORE_DIR}/src/registration.cpp"
    "${ASTRO_CORE_DIR}/src/calibration.cpp"
    "${ASTRO_CORE_DIR}/src/stack.cpp"
    "${ASTRO_CORE_DIR}/src/drizzle.cpp"
    "${ASTRO_CORE_DIR}/src/stack_vulkan.cpp"
    "${ASTRO_CORE_DIR}/src/stack_gles.cpp"
    "${ASTRO_CORE_DIR}/src/develop.cpp"
)
target_include_directories(astro_engine PRIVATE
    "${ASTRO_CORE_DIR}/include"
    "${ASTRO_CORE_DIR}/src"
    "${ASTRO_THIRD_PARTY}"
)
target_compile_definitions(astro_engine PRIVATE ASTRO_HAVE_VULKAN ASTRO_HAVE_GLES)
target_compile_options(astro_engine PRIVATE -O3 -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(astro_engine PRIVATE raw jnigraphics android log EGL GLESv3 vulkan)
