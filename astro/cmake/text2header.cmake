# Embeds a GLSL text file into a C++ header as a raw string literal.
# Usage: cmake -DINPUT=file.comp -DOUTPUT=header.h -DSYMBOL=kFooSrc -P text2header.cmake
if(NOT DEFINED INPUT OR NOT DEFINED OUTPUT OR NOT DEFINED SYMBOL)
    message(FATAL_ERROR "text2header.cmake requires INPUT, OUTPUT and SYMBOL")
endif()
file(READ "${INPUT}" CONTENT)
file(WRITE "${OUTPUT}"
"// Generated from ${INPUT} — do not edit.\n#pragma once\nstatic const char* const ${SYMBOL} = R\"GLSL(\n${CONTENT}\n)GLSL\";\n")
