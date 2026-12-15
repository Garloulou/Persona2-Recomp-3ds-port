# Read binary INPUT and write a C++ header OUTPUT containing ARRAY_NAME and ARRAY_NAME_size.
file(READ "${INPUT}" _hex HEX)
string(LENGTH "${_hex}" _hex_len)
math(EXPR _byte_len "${_hex_len} / 2")
string(REGEX REPLACE "([0-9a-fA-F][0-9a-fA-F])" "0x\\1," _bytes "${_hex}")
file(WRITE "${OUTPUT}"
    "#pragma once\n#include <cstddef>\n#include <cstdint>\n"
    "alignas(4) inline constexpr std::uint8_t ${ARRAY_NAME}[] = {${_bytes}};\n"
    "inline constexpr std::size_t ${ARRAY_NAME}_size = ${_byte_len};\n")
