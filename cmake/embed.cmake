# Writes OUT as a C++ source that defines `const unsigned char NAME[]` with the bytes of IN
# (like Rust's include_str!), plus `std::size_t NAME_len`.
file(READ "${IN}" hex HEX)
string(LENGTH "${hex}" hex_len)
math(EXPR byte_len "${hex_len} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
file(WRITE "${OUT}.tmp" "// Generated from ${IN}; do not edit.\n#include <cstddef>\nnamespace koipy::embedded {\nextern const unsigned char ${NAME}[] = {${bytes}0};\nextern const std::size_t ${NAME}_len = ${byte_len};\n}\n")
file(COPY_FILE "${OUT}.tmp" "${OUT}" ONLY_IF_DIFFERENT)
file(REMOVE "${OUT}.tmp")
