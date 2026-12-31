# Converts a binary file (SPIR-V module) to a C++ header with a byte array.
# Usage: cmake -DINPUT=file.spv -DOUTPUT=header.h -DSYMBOL=kFooSpv -P spv2header.cmake
if(NOT DEFINED INPUT OR NOT DEFINED OUTPUT OR NOT DEFINED SYMBOL)
    message(FATAL_ERROR "spv2header.cmake requires INPUT, OUTPUT and SYMBOL")
endif()
file(READ "${INPUT}" HEX_CONTENT HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," BYTES "${HEX_CONTENT}")
get_filename_component(OUT_NAME "${OUTPUT}" NAME)
file(WRITE "${OUTPUT}"
"// Generated from ${INPUT} — do not edit.\n#pragma once\n#include <cstddef>\nalignas(4) static const unsigned char ${SYMBOL}[] = {${BYTES}};\nstatic const size_t ${SYMBOL}Size = sizeof(${SYMBOL});\n")
