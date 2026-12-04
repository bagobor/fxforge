# cmake -DIN=<file> -DOUT=<header> -DNAME=<identifier> -P EmbedFile.cmake
# Writes the file's bytes as `static const unsigned char NAME[]` with
# `NAME_size`, for a cooked shader package compiled into the binary.
file(READ "${IN}" hex HEX)
string(LENGTH "${hex}" len)
math(EXPR size "${len} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
string(REGEX REPLACE "((0x..,){16})" "\\1\n" bytes "${bytes}")
file(WRITE "${OUT}" "// Generated from ${IN}; do not edit.\n#pragma once\n#include <cstddef>\n"
	"alignas(4) static const unsigned char ${NAME}[] = {\n${bytes}\n};\n"
	"static const size_t ${NAME}_size = ${size};\n")
