# cmake -DIN=<file> -DOUT=<file.c> -DNAME=<id> -P embed_file.cmake: writes
# const unsigned char g_embed_<id>[] and const unsigned int g_embed_<id>_size.
file(READ "${IN}" hex HEX)
string(LENGTH "${hex}" n)
math(EXPR size "${n} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
file(WRITE "${OUT}" "const unsigned char g_embed_${NAME}[] = {${bytes}};\nconst unsigned int g_embed_${NAME}_size = ${size};\n")
